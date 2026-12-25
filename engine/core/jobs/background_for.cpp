#include "background_for.h"

#include "profiler/profiler.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace gws::tasks {
namespace {

void give_way() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__linux__)
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 10);   // Linux: of this thread alone
#endif
}

}  // namespace

unsigned background_threads() {
    // More than eight at once would mostly fill the memory: each may hold a large model.
    return std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u);
}

void background_for(size_t count, const std::function<void(size_t)>& work, const std::function<bool()>& stopped) {
    std::atomic<size_t> next{0};
    std::atomic<bool>   failed{false};
    std::mutex          m;
    std::exception_ptr  why;
    const auto run = [&] {
        gws::profile::set_thread_name("background worker");
        give_way();
        try {
            while (!failed && !(stopped && stopped())) {
                const size_t i = next++;
                if (i >= count) return;
                work(i);
            }
        } catch (...) {
            std::lock_guard<std::mutex> lk(m);
            if (!failed.exchange(true)) why = std::current_exception();
        }
    };
    std::vector<std::thread> threads;
    const size_t want = std::min<size_t>(background_threads(), count);
    threads.reserve(want);
    try {
        while (threads.size() < want) threads.emplace_back(run);
    } catch (const std::system_error&) {      // no more threads to be had: those there are do it
        if (threads.empty()) throw;
    }
    for (std::thread& t : threads) t.join();
    if (why) std::rethrow_exception(why);
}

}  // namespace gws::tasks
