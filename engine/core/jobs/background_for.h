#pragma once

// Many pieces of long work beside a running editor. JobSystem::parallel_for is for the main
// thread and takes every core, which a frame needs; TaskRunner runs one task on one thread.
// This is what such a task calls to use some more: threads of its own, at most half of what
// the machine has, and any of them gives way when a frame wants the core.

#include <cstddef>
#include <functional>

namespace gws::tasks {

/// Calls work(0) ... work(count - 1), in that order but several at once, and waits for them.
/// Once `stopped` says yes no other piece is begun. The first exception out of `work` ends
/// it the same way and is thrown again here.
void background_for(size_t count, const std::function<void(size_t)>& work, const std::function<bool()>& stopped = {});

/// From now on this thread gives way when a frame wants the core: for the start of long work on a
/// thread of a TaskRunner.
void give_way();

/// How many threads it takes when there is work for all of them.
unsigned background_threads();

}  // namespace gws::tasks
