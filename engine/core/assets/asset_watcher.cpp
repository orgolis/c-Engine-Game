#include "asset_watcher.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace gws::assets {
namespace {

// Read mtime + size without throwing. A file being replaced can vanish for a
// moment (a common editor save pattern is write-temp + rename), so a failure
// here means "not there right now", not an error worth logging.
AssetWatcher::State stat_file(const std::string& path) {
    AssetWatcher::State s;
#ifdef _WIN32
    // One question to the disk instead of three, each of which opens the file.
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(fs::u8path(path).c_str(), GetFileExInfoStandard, &d)) return s;
    if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return s;
    if (!(d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        s.exists = true;
        s.mtime  = static_cast<int64_t>(static_cast<uint64_t>(d.ftLastWriteTime.dwHighDateTime) << 32 | d.ftLastWriteTime.dwLowDateTime);
        s.size   = static_cast<uintmax_t>(d.nFileSizeHigh) << 32 | d.nFileSizeLow;
        return s;
    }
    // A link: what it points at counts.
#endif
    std::error_code ec;
    const auto p = fs::u8path(path);
    const auto mtime = fs::last_write_time(p, ec);
    if (ec) return s;
    s.size = fs::file_size(p, ec);
    if (ec) return s;
    s.mtime  = static_cast<int64_t>(mtime.time_since_epoch().count());
    s.exists = true;
    return s;
}

}  // namespace

// One look at a list of files at a time, on a thread that sleeps in between.
class AssetWatcher::Looker {
public:
    struct Look {
        std::vector<std::pair<uint64_t, std::string>> files;    // token, path
        std::vector<State> found;
        double took = 0.0;
    };

    Looker() : thread_([this] { work(); }) {}
    ~Looker() {
        {
            std::lock_guard<std::mutex> lk(m_);
            stop_ = true;
        }
        cv_.notify_one();
        thread_.join();
    }

    /// Nothing sent off that has not been taken yet.
    bool idle() const { return !out_; }

    void send(std::vector<std::pair<uint64_t, std::string>> files) {
        {
            std::lock_guard<std::mutex> lk(m_);
            look_.files = std::move(files);
            asked_ = true;
        }
        out_ = true;
        cv_.notify_one();
    }

    /// The look that was sent off, once it is done.
    bool take(Look& look) {
        if (!out_ || !done_.load(std::memory_order_acquire)) return false;
        std::lock_guard<std::mutex> lk(m_);
        look = std::move(look_);
        look_ = {};
        done_.store(false, std::memory_order_relaxed);
        out_ = false;
        return true;
    }

private:
    void work() {
        std::unique_lock<std::mutex> lk(m_);
        for (;;) {
            cv_.wait(lk, [&] { return stop_ || asked_; });
            if (stop_) return;
            asked_ = false;
            Look look = std::move(look_);
            lk.unlock();
            const auto from = std::chrono::steady_clock::now();
            look.found.reserve(look.files.size());
            for (const auto& [token, path] : look.files) {
                if (stop_) return;
                look.found.push_back(stat_file(path));
            }
            look.took = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
            lk.lock();
            look_ = std::move(look);
            done_.store(true, std::memory_order_release);
        }
    }

    std::mutex m_;
    std::condition_variable cv_;
    Look look_;                         // under m_
    bool asked_ = false;                // under m_
    std::atomic<bool> stop_{false};
    std::atomic<bool> done_{false};
    bool out_ = false;                  // the owner's thread only
    std::thread thread_;                // last: it uses everything above
};

AssetWatcher::AssetWatcher() = default;
AssetWatcher::~AssetWatcher() = default;
AssetWatcher::AssetWatcher(AssetWatcher&&) noexcept = default;
AssetWatcher& AssetWatcher::operator=(AssetWatcher&&) noexcept = default;

AssetWatcher::State AssetWatcher::look(const std::string& path) { return stat_file(path); }

uint64_t AssetWatcher::watch(std::string path, Callback on_change) {
    if (path.empty() || !on_change) return 0;
    const State now = stat_file(path);
    return watch(std::move(path), now, std::move(on_change));
}

uint64_t AssetWatcher::watch(std::string path, const State& now, Callback on_change) {
    if (path.empty() || !on_change) return 0;

    Entry e;
    e.token     = next_token_++;
    e.path      = std::move(path);
    e.on_change = std::move(on_change);
    // Seed with the CURRENT state so merely starting to watch never fires a
    // change. Watching a file must not itself look like an edit.
    e.exists = now.exists;
    e.mtime  = now.mtime;
    e.size   = now.size;

    const uint64_t token = e.token;
    entries_.push_back(std::move(e));
    return token;
}

void AssetWatcher::unwatch(uint64_t token) {
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                  [token](const Entry& e) { return e.token == token; }),
                   entries_.end());
}

void AssetWatcher::unwatch_path(const std::string& path) {
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                  [&path](const Entry& e) { return e.path == path; }),
                   entries_.end());
}

void AssetWatcher::clear() { entries_.clear(); }

size_t AssetWatcher::pending_count() const {
    size_t n = 0;
    for (const auto& e : entries_) if (e.pending) ++n;
    return n;
}

void AssetWatcher::take_in(Entry& e, const State& found, double now_seconds,
                           std::vector<std::pair<Callback, std::string>>& fire) const {
    // Deletion is not a change to report — a file vanishing is usually the
    // middle of a save, and there is nothing useful to reload from. Drop
    // any pending change and wait for it to come back.
    if (!found.exists) {
        e.exists  = false;
        e.pending = false;
        return;
    }

    const bool differs = !e.exists || found.mtime != e.mtime || found.size != e.size;

    if (differs) {
        // Restart the settle timer whenever the file is still moving, so a
        // long write is reported once when it finishes rather than N times
        // while it is in progress.
        if (!e.pending || found.mtime != e.pending_mtime || found.size != e.pending_size) {
            e.pending       = true;
            e.pending_since = now_seconds;
            e.pending_mtime = found.mtime;
            e.pending_size  = found.size;
            // Deliberately falls through to the settle check rather than
            // waiting for the next poll: with settle_ == 0 the documented
            // behaviour is to fire immediately, and costing every change an
            // extra poll interval would quietly contradict that.
        }
    } else if (!e.pending) {
        return;
    }

    // Steady for at least settle_ seconds -> the writer is done.
    if (e.pending && (now_seconds - e.pending_since) >= settle_) {
        e.exists  = true;
        e.mtime   = e.pending_mtime;
        e.size    = e.pending_size;
        e.pending = false;
        fire.emplace_back(e.on_change, e.path);
    }
}

// Callbacks are collected and run AFTER the entries were gone through. A reload
// handler is allowed to watch or unwatch files (loading a mesh may pick up a new
// material), and doing that in between would invalidate the vector.
size_t AssetWatcher::run(std::vector<std::pair<Callback, std::string>>& fire) {
    for (auto& [cb, path] : fire) {
        try {
            cb(path);
        } catch (const std::exception& ex) {
            // One asset failing to reload must not take down the editor or stop
            // the other reloads in this batch.
            spdlog::error("[watch] reload handler threw for '{}': {}", path, ex.what());
        } catch (...) {
            spdlog::error("[watch] reload handler threw for '{}'", path);
        }
    }
    return fire.size();
}

size_t AssetWatcher::poll(double now_seconds) {
    if (now_seconds - last_poll_ < poll_interval_) return 0;
    last_poll_ = now_seconds;

    std::vector<std::pair<Callback, std::string>> fire;
    for (auto& e : entries_) take_in(e, stat_file(e.path), now_seconds, fire);
    return run(fire);
}

size_t AssetWatcher::poll_behind(double now_seconds) {
    std::vector<std::pair<Callback, std::string>> fire;
    Looker::Look look;
    if (looker_ && looker_->take(look)) {
        // The files that were asked for are still in the order they were
        // registered in; some may be gone since, others new behind them.
        size_t at = 0;
        for (auto& e : entries_) {
            while (at < look.files.size() && look.files[at].first < e.token) ++at;
            if (at == look.files.size()) break;
            if (look.files[at].first == e.token) take_in(e, look.found[at], now_seconds, fire);
        }
        if (look.took > 0.25 * poll_interval_)      // a slow disk: it rests as long as it worked
            last_poll_ = std::max(last_poll_, now_seconds + look.took - poll_interval_);
    }
    if (!entries_.empty() && now_seconds - last_poll_ >= poll_interval_ && (!looker_ || looker_->idle())) {
        last_poll_ = now_seconds;
        if (!looker_) looker_ = std::make_unique<Looker>();
        std::vector<std::pair<uint64_t, std::string>> files;
        files.reserve(entries_.size());
        for (const auto& e : entries_) files.emplace_back(e.token, e.path);
        looker_->send(std::move(files));
    }
    return run(fire);
}

}  // namespace gws::assets
