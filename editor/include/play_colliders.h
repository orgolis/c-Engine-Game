#pragma once

// ====================
// Colliders that come while the game already runs
// ====================
//
// On a large map Play begins with the colliders around the player; the others are made in the
// background, near first, and join the physics world a few at a time. These are the parts of
// that which know nothing of scenes and bodies (ScenePlaybackManager puts them together):
//   PlacesToCome   where something is still missing, so that nobody falls through it
//   NearestFirst   what can join, in the order it does
//   OrderedWork    background work whose order may change while it runs
//   LaterWrites    what is written to the disk once nobody waits for anything else

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

namespace schizo::editor {

/// Rectangles of the ground, x and z from and to, that wait for their colliders. The height
/// does not count: whoever is high above missing ground would fall through it all the same.
class PlacesToCome {
public:
    uint32_t add(const glm::vec4& box);
    void     arrange();                 // once, after the first ones; what is added later finds its cells itself
    void     here(uint32_t i);          // it waits no longer
    void     clear() { *this = {}; }
    bool     waits(uint32_t i) const { return i < waits_.size() && waits_[i]; }
    bool     empty() const { return left_ == 0; }
    size_t   left() const { return left_; }
    /// Does one of them reach into this rectangle?
    bool     any_in(const glm::vec4& box) const;
    /// How far it is from here to the rectangle; 0 inside.
    static float away(const glm::vec4& box, const glm::vec2& from) {
        return glm::length(glm::max(glm::max(glm::vec2(box.x, box.y) - from, from - glm::vec2(box.z, box.w)), glm::vec2(0.0f)));
    }
    float    away(uint32_t i, const glm::vec2& from) const { return away(boxes_[i], from); }

private:
    static constexpr int kSide = 64;
    struct Cells { int x0, z0, x1, z1; size_t count() const { return static_cast<size_t>(x1 - x0 + 1) * static_cast<size_t>(z1 - z0 + 1); } };
    Cells cells_of(const glm::vec4& box) const;
    void  put(uint32_t i);
    static constexpr size_t kWide = 256;        // in more cells than that: asked every time instead

    std::vector<glm::vec4>             boxes_;
    std::vector<uint8_t>               waits_;
    std::vector<std::vector<uint32_t>> cells_;  // rows of kSide
    std::vector<uint32_t>              wide_;
    glm::vec2                          from_{0.0f}, step_{1.0f};
    size_t                             left_ = 0;
};

/// Hands out the nearest of many. Only the next thousand are ever put in order, so a new one,
/// and somebody who runs through a map with a hundred thousand squares, cost next to nothing.
class NearestFirst {
public:
    void     add(uint32_t id, float away);
    void     order(const std::function<float(uint32_t id)>& away);      // all of them have another distance now
    uint32_t take();                    // not when empty
    bool     empty() const { return items_.empty(); }
    void     clear() { *this = {}; }

private:
    static constexpr size_t kAtOnce = 1024;
    std::vector<std::pair<float, uint32_t>> items_;      // the nearest `sorted_` at the end, the very nearest last
    size_t sorted_ = 0;
};

/// Pieces of work on background threads (as many as gws::tasks::background_threads()), the
/// nearest first. A piece may only touch what it owns or shares: it outlives the Play it is for.
class OrderedWork {
public:
    using Stopped = std::function<bool()>;
    using Piece   = std::function<void(const Stopped& stopped)>;

    OrderedWork();
    ~OrderedWork();                     // stop(), and waits for the pieces that are in hand
    OrderedWork(const OrderedWork&) = delete;
    OrderedWork& operator=(const OrderedWork&) = delete;

    void add(uint32_t id, float away, Piece piece);
    /// Asks how far away each piece is now that nobody has begun.
    void order(const std::function<float(uint32_t id)>& away);
    /// The pieces done since the last time. `wait`: for one at least, when there is any to come.
    std::vector<uint32_t> take_done(bool wait = false);
    /// Begins no other piece, and tells those in hand to end. Does not wait for them.
    void stop();
    /// After stop(): no thread of it runs any more.
    bool ended() const;

private:
    struct Shared;
    std::shared_ptr<Shared> shared_;
    std::thread             thread_;
};

/// Files written when there is nothing better to do, in the order they came.
class LaterWrites {
public:
    LaterWrites();
    ~LaterWrites();                     // waits for the file in hand; the others are not written
    LaterWrites(const LaterWrites&) = delete;
    LaterWrites& operator=(const LaterWrites&) = delete;

    void   add(std::function<void()> write);        // from any thread
    void   start();                     // goes on until all are written, or pause()
    void   pause();                     // after the file in hand. Does not wait for it
    void   finish();                    // waits until all are written
    size_t left() const;

private:
    struct Shared;
    std::shared_ptr<Shared> shared_;
    std::thread             thread_;
};

}  // namespace schizo::editor
