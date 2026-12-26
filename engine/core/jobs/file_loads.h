#pragma once

// ============================================================================
// FileLoads — files that are read once each, beside the picture.
//
// Somebody asks for a file every frame until it is there. The first time it is put down to be
// read, on a thread of its own; the most urgent first, whatever order they were asked in. What
// came of it is kept, also that it could not be read. Of the main thread, all but the reading.
// ============================================================================

#include "background_for.h"
#include "task_runner.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

namespace gws::tasks {

template <class T>
class FileLoads {
public:
    enum class State { Waiting, There, Failed };
    /// Reads a file, on any thread. An exception: it could not be, and why.
    using Read = std::function<std::shared_ptr<T>(const std::string& path)>;

    /// `at_a_time`: so many are read at once.
    explicit FileLoads(Read read, unsigned at_a_time = 4) : read_(std::move(read)), most_(std::max(1u, at_a_time)) {}

    /// How it is with a file. The smaller `away`, the earlier its turn; the smallest that anybody
    /// says counts. Reading begins at the next poll().
    State ask(const std::string& path, float away = 0.0f) {
        const auto [it, first] = files_.try_emplace(path);
        File& f = it->second;
        if (first) { f.away = away; ++waiting_; }
        else if (f.state == State::Waiting) f.away = std::min(f.away, away);
        return f.state;
    }

    /// The same, but it is there or has failed when this returns.
    State now(const std::string& path) {
        ask(path, -1.0f);
        File& f = files_.at(path);
        if (f.state == State::Waiting && !f.begun) {
            Out got;
            read(path, got);
            finish(f, got);
        }
        while (f.state == State::Waiting) {      // (a thread is at it: not a second time)
            runner_.poll();
            if (f.state == State::Waiting) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return f.state;
    }

    /// What was read; null as long as nothing was.
    std::shared_ptr<T> get(const std::string& path) const {
        const auto it = files_.find(path);
        return it == files_.end() ? nullptr : it->second.what;
    }
    /// Why not.
    std::string error(const std::string& path) const {
        const auto it = files_.find(path);
        return it == files_.end() ? std::string() : it->second.error;
    }

    /// Once a frame: takes what is done, and begins the next ones.
    void poll() {
        runner_.poll();
        while (begun_ < most_ && begun_ < waiting_) {
            auto next = files_.end();
            for (auto it = files_.begin(); it != files_.end(); ++it) {
                const File& f = it->second;
                if (f.state != State::Waiting || f.begun) continue;
                if (next == files_.end() || f.away < next->second.away || (f.away == next->second.away && it->first < next->first)) next = it;
            }
            if (next == files_.end()) return;
            next->second.begun = true;
            ++begun_;
            runner_.start(most_);
            const auto got = std::make_shared<Out>();
            runner_.submit("Reading a file", [this, path = next->first, got](TaskContext&) {
                give_way();
                read(path, *got);
            }, [this, path = next->first, got](const TaskInfo&) {
                --begun_;
                if (const auto it = files_.find(path); it != files_.end()) finish(it->second, *got);
            });
        }
    }

    /// So many are not there yet.
    size_t loading() const { return waiting_; }

    /// Forgets them all. (Waits for those that are being read.)
    void clear() {
        runner_.stop();
        files_.clear();
        waiting_ = begun_ = 0;
    }

private:
    struct File {
        State              state = State::Waiting;
        bool               begun = false;
        float              away = 0.0f;
        std::shared_ptr<T> what;
        std::string        error;
    };
    struct Out {
        std::shared_ptr<T> what;
        std::string        error = "nothing came of it";
    };
    void read(const std::string& path, Out& out) const {
        try { out.what = read_(path); }
        catch (const std::exception& e) { out.error = e.what(); }
        catch (...) {}
    }
    void finish(File& f, Out& got) {
        if (f.state != State::Waiting) return;
        --waiting_;
        f.state = got.what ? State::There : State::Failed;
        f.what = std::move(got.what);
        if (!f.what) f.error = std::move(got.error);
    }

    Read     read_;
    unsigned most_;
    std::unordered_map<std::string, File> files_;
    size_t   waiting_ = 0, begun_ = 0;
    TaskRunner runner_;      // last: its threads end before anything they use
};

}  // namespace gws::tasks
