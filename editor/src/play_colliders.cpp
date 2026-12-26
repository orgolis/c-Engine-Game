#include "play_colliders.h"

#include "jobs/background_for.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <utility>

namespace schizo::editor {

// ---- PlacesToCome ----

PlacesToCome::Cells PlacesToCome::cells_of(const glm::vec4& box) const {
    const auto at = [](float v, float from, float step) { return static_cast<int>(std::clamp((v - from) / step, 0.0f, static_cast<float>(kSide - 1))); };
    return {at(box.x, from_.x, step_.x), at(box.y, from_.y, step_.y), at(box.z, from_.x, step_.x), at(box.w, from_.y, step_.y)};
}

uint32_t PlacesToCome::add(const glm::vec4& box) {
    const auto i = static_cast<uint32_t>(boxes_.size());
    boxes_.push_back(box);
    if (cells_.empty()) return i;
    waits_.push_back(1);
    ++left_;
    put(i);
    return i;
}

void PlacesToCome::put(uint32_t i) {
    const Cells c = cells_of(boxes_[i]);      // (outside of all: the cells at the edge)
    if (c.count() > kWide) { wide_.push_back(i); return; }
    for (int z = c.z0; z <= c.z1; ++z)
        for (int x = c.x0; x <= c.x1; ++x) cells_[static_cast<size_t>(z) * kSide + x].push_back(i);
}

void PlacesToCome::arrange() {
    glm::vec2 lo(1e30f), hi(-1e30f);
    for (const glm::vec4& b : boxes_) {
        lo = glm::min(lo, glm::vec2(b.x, b.y));
        hi = glm::max(hi, glm::vec2(b.z, b.w));
    }
    from_ = lo;
    step_ = glm::max((hi - lo) / static_cast<float>(kSide), glm::vec2(1.0f));
    waits_.assign(boxes_.size(), 1);
    left_ = boxes_.size();
    cells_.assign(static_cast<size_t>(kSide) * kSide, {});
    wide_.clear();
    for (uint32_t i = 0; i < boxes_.size(); ++i) put(i);
}

void PlacesToCome::here(uint32_t i) {
    if (!waits(i)) return;
    waits_[i] = 0;
    --left_;
    const auto drop = [i](std::vector<uint32_t>& from) {
        const auto at = std::find(from.begin(), from.end(), i);
        if (at != from.end()) { *at = from.back(); from.pop_back(); }
    };
    const Cells c = cells_of(boxes_[i]);
    if (c.count() > kWide) { drop(wide_); return; }
    for (int z = c.z0; z <= c.z1; ++z)
        for (int x = c.x0; x <= c.x1; ++x) drop(cells_[static_cast<size_t>(z) * kSide + x]);
}

bool PlacesToCome::any_in(const glm::vec4& box) const {
    if (left_ == 0) return false;
    const auto touches = [&](uint32_t i) {
        const glm::vec4& b = boxes_[i];
        return b.x <= box.z && b.z >= box.x && b.y <= box.w && b.w >= box.y;
    };
    if (std::any_of(wide_.begin(), wide_.end(), touches)) return true;
    const Cells c = cells_of(box);
    for (int z = c.z0; z <= c.z1; ++z)
        for (int x = c.x0; x <= c.x1; ++x) {
            const auto& cell = cells_[static_cast<size_t>(z) * kSide + x];
            if (std::any_of(cell.begin(), cell.end(), touches)) return true;
        }
    return false;
}

// ---- NearestFirst ----

void NearestFirst::add(uint32_t id, float away) {
    const std::pair<float, uint32_t> item{away, id};
    const auto sorted = items_.end() - static_cast<std::ptrdiff_t>(sorted_);
    if (sorted_ == 0 || item > *sorted) { items_.insert(sorted, item); return; }
    items_.insert(std::upper_bound(sorted, items_.end(), item, std::greater<>()), item);
    ++sorted_;
}

void NearestFirst::order(const std::function<float(uint32_t)>& away) {
    for (auto& item : items_) item.first = away(item.second);
    sorted_ = 0;
}

uint32_t NearestFirst::take() {
    if (sorted_ == 0) {
        sorted_ = std::min(items_.size(), kAtOnce);
        const auto from = items_.end() - static_cast<std::ptrdiff_t>(sorted_);
        std::nth_element(items_.begin(), from, items_.end(), std::greater<>());
        std::sort(from, items_.end(), std::greater<>());
    }
    const uint32_t id = items_.back().second;
    items_.pop_back();
    --sorted_;
    return id;
}

// ---- OrderedWork ----

struct OrderedWork::Shared {
    struct Item { uint32_t id; float away; Piece piece; };
    std::mutex              m;
    std::condition_variable more, done_one;
    std::vector<Item>       items;      // the nearest at the end
    std::vector<uint32_t>   done;
    size_t                  in_hand = 0;
    std::atomic<bool>       stop{false}, ended{false};

    static bool farther(const Item& a, const Item& b) { return a.away > b.away; }

    void run() {
        const Stopped stopped = [this] { return stop.load(); };
        std::unique_lock<std::mutex> lk(m);
        for (;;) {
            more.wait(lk, [&] { return stop || !items.empty(); });
            if (stop) return;
            Item item = std::move(items.back());
            items.pop_back();
            ++in_hand;
            lk.unlock();
            try {
                item.piece(stopped);
            } catch (const std::exception& e) {      // (no memory for it: then it has no collider, and the game goes on)
                spdlog::error("[physics] a collider could not be made: {}", e.what());
            }
            item.piece = nullptr;
            lk.lock();
            --in_hand;
            done.push_back(item.id);
            done_one.notify_all();
        }
    }
};

OrderedWork::OrderedWork() : shared_(std::make_shared<Shared>()) {
    thread_ = std::thread([s = shared_] {
        try {
            gws::tasks::background_for(gws::tasks::background_threads(), [&](size_t) { s->run(); });
        } catch (const std::exception& e) {
            spdlog::error("[physics] no thread for the colliders to come: {}", e.what());
        }
        s->ended = true;
    });
}

OrderedWork::~OrderedWork() {
    stop();
    if (thread_.joinable()) thread_.join();
}

void OrderedWork::add(uint32_t id, float away, Piece piece) {
    std::lock_guard<std::mutex> lk(shared_->m);
    Shared::Item item{id, away, std::move(piece)};
    auto& items = shared_->items;
    items.insert(std::upper_bound(items.begin(), items.end(), item, Shared::farther), std::move(item));
    shared_->more.notify_one();
}

void OrderedWork::order(const std::function<float(uint32_t)>& away) {
    std::lock_guard<std::mutex> lk(shared_->m);
    for (auto& item : shared_->items) item.away = away(item.id);
    std::stable_sort(shared_->items.begin(), shared_->items.end(), Shared::farther);
}

std::vector<uint32_t> OrderedWork::take_done(bool wait) {
    std::unique_lock<std::mutex> lk(shared_->m);
    if (wait) shared_->done_one.wait(lk, [&] { return !shared_->done.empty() || (shared_->items.empty() && shared_->in_hand == 0) || shared_->ended; });
    return std::exchange(shared_->done, {});
}

void OrderedWork::stop() {
    std::vector<Shared::Item> dropped;      // (let go of outside the lock)
    std::lock_guard<std::mutex> lk(shared_->m);
    shared_->stop = true;
    dropped.swap(shared_->items);
    shared_->more.notify_all();
}

bool OrderedWork::ended() const { return shared_->ended; }

// ---- LaterWrites ----

struct LaterWrites::Shared {
    mutable std::mutex                m;
    std::condition_variable           ended;
    std::deque<std::function<void()>> writes;
    bool                              stop = false, runs = false;

    void one_after_another() {
        std::unique_lock<std::mutex> lk(m);
        while (!stop && !writes.empty()) {
            auto write = std::move(writes.front());
            writes.pop_front();
            lk.unlock();
            try { write(); } catch (const std::exception& e) { spdlog::warn("[physics] a collision shape was not kept on disk: {}", e.what()); }
            write = nullptr;
            lk.lock();
        }
    }
    void run() {
        for (;;) {
            try { gws::tasks::background_for(2, [this](size_t) { one_after_another(); }); } catch (const std::exception&) { pause(); }
            std::lock_guard<std::mutex> lk(m);
            if (!stop && !writes.empty()) continue;      // some came at the last moment
            runs = false;
            ended.notify_all();
            return;
        }
    }
    void pause() { std::lock_guard<std::mutex> lk(m); stop = true; }
};

LaterWrites::LaterWrites() : shared_(std::make_shared<Shared>()) {}

LaterWrites::~LaterWrites() {
    pause();
    if (thread_.joinable()) thread_.join();
}

void LaterWrites::add(std::function<void()> write) {
    std::lock_guard<std::mutex> lk(shared_->m);
    shared_->writes.push_back(std::move(write));
}

void LaterWrites::start() {
    {
        std::lock_guard<std::mutex> lk(shared_->m);
        shared_->stop = false;
        if (shared_->runs || shared_->writes.empty()) return;
        shared_->runs = true;
    }
    if (thread_.joinable()) thread_.join();      // it has said that it ends
    thread_ = std::thread([s = shared_] { s->run(); });
}

void LaterWrites::pause() { shared_->pause(); }

void LaterWrites::finish() {
    start();
    std::unique_lock<std::mutex> lk(shared_->m);
    shared_->ended.wait(lk, [&] { return !shared_->runs; });
}

size_t LaterWrites::left() const {
    std::lock_guard<std::mutex> lk(shared_->m);
    return shared_->writes.size();
}

}  // namespace schizo::editor
