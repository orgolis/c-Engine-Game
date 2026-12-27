#pragma once

// ============================================================================
// Near first: which of many things that do not all fit are kept
// ============================================================================
//
// A map can have more models than the graphics card has room for. This decides which of
// them it has: from the points that count (the camera, the players) outward until the
// budget is used up. No device and no files here, so tools/world_check can test it.
//
//   What is wanted   the nearest ones, one after the other, as long as they fit. The first
//                    that does not fit ends the list: nothing further off is there instead
//                    of something nearer.
//   The border       one that is there counts as a little nearer than it is. So two at the
//                    same distance do not take each other's place with every step.
//   In which order   by distance, but what is in front of the camera and what is large
//                    before the rest at about the same distance.
//   What goes        only what is not wanted, and only to make room. First what nobody uses,
//                    then the furthest. While all of it fits nothing goes.
// ============================================================================

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

namespace schizo::world {

/// How far from a point to a box; 0 inside of it.
inline float distance_to_box(const glm::vec3& p, const glm::vec3& lo, const glm::vec3& hi) {
    return glm::length(glm::max(glm::max(lo - p, p - hi), glm::vec3(0.0f)));
}

/// One of the things.
struct NearFirst {
    /// Beyond every distance: it is kept if there is room, but not fetched (what is switched off) ...
    static constexpr float kSpare  = 1e30f;
    /// ... and nobody uses it.
    static constexpr float kNobody = 2e30f;

    float    distance = kNobody;   ///< of the nearest place it stands in to the nearest point that counts
    float    size     = 0.0f;      ///< of the largest place it stands in: half its box's diagonal, in metres
    bool     ahead    = false;     ///< one of its places is in front of the camera
    bool     there    = false;     ///< the card has it
    uint64_t bytes    = 0;         ///< that it needs there

    /// How much nearer one counts that is there: a step or two, and a tenth of the way.
    static float counts_as(float distance, bool there) {
        return there && distance < kSpare ? std::max(0.0f, distance * 0.9f - 5.0f) : distance;
    }

    /// What comes first when it has to be fetched. Twice the distance is one step, and so is
    /// being behind the camera, or a sixteenth of the size.
    float turn() const {
        const float seen = std::clamp(size, 0.25f, 256.0f);
        return std::log2(std::max(distance, 4.0f)) + (ahead ? 0.0f : 1.0f) - 0.25f * std::log2(seen);
    }
};

struct NearFirstPlan {
    std::vector<uint32_t> fetch;       ///< wanted and not there, the first to be fetched first
    std::vector<uint32_t> go;          ///< there and not wanted, the first to go first
    std::vector<uint32_t> too_large;   ///< would not fit even alone
    uint64_t wanted_bytes = 0;         ///< of all that is wanted, there or not. Never more than the budget
    size_t   wanted = 0;
    bool     all_fit = true;           ///< everything that somebody uses is wanted
    float    reach = 0.0f;             ///< how far off the furthest one is that is wanted
    std::vector<std::pair<float, uint32_t>> order;   ///< (keeps its memory from one time to the next)
};

/// `all`: things whose size is not known have 0 bytes and should be left out by the caller.
inline void plan_near_first(const std::vector<NearFirst>& all, uint64_t budget, NearFirstPlan& out) {
    out.fetch.clear();
    out.go.clear();
    out.too_large.clear();
    out.wanted_bytes = 0;
    out.wanted       = 0;
    out.all_fit      = true;
    out.reach        = 0.0f;

    auto& order = out.order;
    order.clear();
    uint64_t together = 0;
    for (uint32_t i = 0; i < all.size(); ++i) {
        const NearFirst& t = all[i];
        if (t.distance >= NearFirst::kSpare) {
            if (t.there) out.go.push_back(i);
            continue;
        }
        if (t.bytes > budget) {
            out.all_fit = false;
            out.too_large.push_back(i);
            if (t.there) out.go.push_back(i);
            continue;
        }
        order.emplace_back(NearFirst::counts_as(t.distance, t.there), i);
        together += t.bytes;
    }
    // While all fit, nobody asks for their order.
    if (together > budget) std::sort(order.begin(), order.end());
    bool room = true;
    for (const auto& [distance, i] : order) {
        const NearFirst& t = all[i];
        room = room && out.wanted_bytes + t.bytes <= budget;
        if (!room) {
            out.all_fit = false;
            if (t.there) out.go.push_back(i);
            continue;
        }
        out.wanted_bytes += t.bytes;
        ++out.wanted;
        out.reach = std::max(out.reach, t.distance);
        if (!t.there) out.fetch.push_back(i);
    }
    order.clear();
    for (const uint32_t i : out.fetch) order.emplace_back(all[i].turn(), i);
    std::sort(order.begin(), order.end());
    for (size_t k = 0; k < order.size(); ++k) out.fetch[k] = order[k].second;
    std::sort(out.go.begin(), out.go.end(), [&](uint32_t a, uint32_t b) {
        return all[a].distance != all[b].distance ? all[a].distance > all[b].distance : a < b;
    });
}

// ---- How much there is room for --------------------------------------------

/// What the driver and the allocator say about the card's own memory, in bytes.
struct CardMemory {
    uint64_t budget = 0;      ///< how much this program may use of it, as the driver says; 0: it does not say
    uint64_t in_use = 0;      ///< how much it uses, as the driver says
    uint64_t blocks = 0;      ///< how much of that the allocator holds ...
    uint64_t given = 0;       ///< ... and how much of it is given out. The rest can be used again
    uint64_t things = 0;      ///< how much of what is in use the things themselves are
};

/// What is left for the things: the budget without what everything else uses, and without a
/// reserve for what comes and goes (a sixth, and at least 1 GB of a card that has 4).
inline uint64_t room_on_card(const CardMemory& m) {
    if (m.budget == 0) return UINT64_MAX;
    const uint64_t reserve = std::max(m.budget / 6, std::min<uint64_t>(1ull << 30, m.budget / 4));
    const uint64_t empty   = m.blocks > m.given ? m.blocks - m.given : 0;
    const uint64_t others  = m.in_use > empty + m.things ? m.in_use - empty - m.things : 0;
    const uint64_t least   = m.budget / 8;       // something has to be seen, however full the card is
    const uint64_t taken   = others + reserve;
    return std::max(least, m.budget > taken ? m.budget - taken : 0);
}

/// The same from frame to frame without every small change: a budget that trembles would let
/// things come and go at the border.
class SteadyRoom {
public:
    /// `seconds`: any clock that only goes forward.
    uint64_t see(uint64_t room, double seconds) {
        const uint64_t apart = room > room_ ? room - room_ : room_ - room;
        if (room_ == 0) {
            room_ = room;
        } else if (apart <= std::max<uint64_t>(room_ / 16, 64ull << 20)) {
            since_ = seconds;
        } else if (seconds - since_ >= (room < room_ ? 0.5 : 3.0)) {      // it has been so for a while
            room_  = room;
            since_ = seconds;
        }
        return room_;
    }
private:
    uint64_t room_ = 0;
    double   since_ = 0.0;
};

}  // namespace schizo::world
