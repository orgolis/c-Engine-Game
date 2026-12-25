#pragma once

// The job system as engine/scene takes it (each.h): the parts of some work on all cores. For the main
// thread and the workers only, like the job system itself.

#include <cstddef>
#include <functional>

#include "jobs/job_system.h"

namespace schizo::editor {

inline void on_all_cores(std::size_t n, const std::function<void(std::size_t)>& one) {
    auto& jobs = gws::jobs::JobSystem::instance();
    if (n > 1 && jobs.initialized()) jobs.parallel_for(0, n, [&one](std::size_t i) { one(i); }, 1);
    else for (std::size_t i = 0; i < n; ++i) one(i);
}

}  // namespace schizo::editor
