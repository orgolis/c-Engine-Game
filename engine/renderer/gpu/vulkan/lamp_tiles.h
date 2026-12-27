/**
 * @file lamp_tiles.h
 * @brief The lamps' shadow map: one picture cut into tiles, and which lamp gets which of them.
 *        Without the card.
 *
 * Only for cards that do not trace rays. A spot light takes one tile, a point light six, one
 * for each way it shines. Lamps that are large in the view get tiles of 512 texels, the others
 * 256. A lamp keeps its tiles while it is there, and they are drawn again when it or something
 * around it moved. lamp_shadow.glsl finds a place in them the way lamp_place() does.
 */
#pragma once

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace gws::renderer::gpu {

struct LampTiles {
    static constexpr uint32_t kSide = 4096, kLarge = 512, kSmall = 256;
    static constexpr uint32_t kLargeTiles = 32, kTiles = kLargeTiles + 128;   // the upper half, the lower half
    /// Texels around a tile's edge that belong to it but show what lies beside its view: the
    /// filter must not look into the neighbour.
    static constexpr float kBorder = 5.0f;
    static constexpr float kNear = 0.05f;   // metres

    struct Rect { uint32_t x, y, side; };
    static constexpr Rect rect(uint32_t tile) {
        if (tile < kLargeTiles) return {tile % 8 * kLarge, tile / 8 * kLarge, kLarge};
        tile -= kLargeTiles;
        return {tile % 16 * kSmall, kSide / 2 + tile / 16 * kSmall, kSmall};
    }
};

struct Lamp {
    uint64_t  id = 0;               // the same lamp in every frame
    bool      spot = false;
    glm::vec3 at{0.0f}, dir{0.0f, -1.0f, 0.0f};
    float     reach = 1.0f;         // metres, to where its light ends
    float     outer_cos = 0.0f;     // a spot's
    int       detail = 0;           // -1 small tiles, 1 large ones, 0 by its size in the view

    uint32_t tiles() const { return spot ? 1u : 6u; }
    bool operator==(const Lamp&) const = default;
};

/// The way one of a lamp's tiles looks: ahead, across and down in it, and how wide.
struct LampView {
    glm::vec3 ahead, across, down;
    float     wide;   // the tangent of half its angle
};
inline LampView lamp_view(const Lamp& l, uint32_t tile) {
    LampView v{};
    if (!l.spot) {
        const int axis = static_cast<int>(tile / 2);
        v.ahead[axis] = tile % 2 ? -1.0f : 1.0f;
        v.across[(axis + 1) % 3] = 1.0f;
        v.down[(axis + 2) % 3] = 1.0f;
        v.wide = 1.0f;
        return v;
    }
    v.ahead  = l.dir;
    v.across = glm::normalize(glm::cross(l.dir, std::abs(l.dir.y) > 0.99f ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f)));
    v.down   = glm::cross(v.across, l.dir);
    const float c = std::clamp(l.outer_cos, 0.17f, 0.9999f);   // up to 160 degrees
    v.wide = std::sqrt(1.0f - c * c) / c;
    return v;
}

/// How much of a tile its view fills.
inline float lamp_filled(uint32_t side) { return 1.0f - 2.0f * LampTiles::kBorder / static_cast<float>(side); }

/// World to clip space, for drawing a tile. Depth 0 near the lamp, 1 where its light ends.
inline glm::mat4 lamp_view_proj(const Lamp& l, uint32_t tile, uint32_t side) {
    const LampView v = lamp_view(l, tile);
    const float k = lamp_filled(side) / v.wide;
    const float deep = l.reach / (l.reach - LampTiles::kNear);
    const auto row = [&](const glm::vec3& n, float add) { return glm::vec4(n, add - glm::dot(n, l.at)); };
    return glm::transpose(glm::mat4(row(v.across * k, 0.0f), row(v.down * k, 0.0f), row(v.ahead * deep, -LampTiles::kNear * deep), row(v.ahead, 0.0f)));
}

/// Where a place is in the lamp's tiles: which one, across and down in it (0..1), and how deep.
struct LampPlace { uint32_t tile; glm::vec2 on; float deep; bool in; };
inline LampPlace lamp_place(const Lamp& l, uint32_t side, const glm::vec3& p) {
    const glm::vec3 d = p - l.at;
    uint32_t tile = 0;
    if (!l.spot) {
        const glm::vec3 a = glm::abs(d);
        const int axis = a.x >= a.y && a.x >= a.z ? 0 : a.y >= a.z ? 1 : 2;
        tile = static_cast<uint32_t>(axis * 2 + (d[axis] < 0.0f ? 1 : 0));
    }
    const LampView v = lamp_view(l, tile);
    const float z = glm::dot(d, v.ahead);
    LampPlace out{tile, glm::vec2(0.0f), 0.0f, false};
    if (z <= LampTiles::kNear) return out;
    out.on   = glm::vec2(glm::dot(d, v.across), glm::dot(d, v.down)) / (z * v.wide) * lamp_filled(side) * 0.5f + 0.5f;
    out.deep = l.reach / (l.reach - LampTiles::kNear) * (1.0f - LampTiles::kNear / z);
    out.in   = out.on.x >= 0.0f && out.on.x <= 1.0f && out.on.y >= 0.0f && out.on.y <= 1.0f && out.deep <= 1.0f;
    return out;
}

/// Who has which tiles, and whose are drawn next.
class LampPlan {
public:
    /// So many lamps are looked at in a frame, for whether something around them moved ...
    static constexpr uint32_t kLooks = 3;
    /// ... and so many new or changed ones are drawn.
    static constexpr uint32_t kNew = 6;

    /// The lamps of the frame that throw a shadow.
    void choose(const std::vector<Lamp>& lamps, const glm::vec3& eye) {
        order_.clear();
        for (uint32_t i = 0; i < lamps.size(); ++i)
            order_.push_back({lamps[i].reach / std::max(glm::length(lamps[i].at - eye), 1.0f), i});
        std::sort(order_.begin(), order_.end(), [&](const Rank& a, const Rank& b) { return a.size != b.size ? a.size > b.size : lamps[a.lamp].id < lamps[b.lamp].id; });
        uint32_t large = LampTiles::kLargeTiles, small = LampTiles::kTiles - LampTiles::kLargeTiles;
        std::array<bool, LampTiles::kTiles> taken{};
        // The largest first. Whoever keeps the size of its tiles keeps the tiles.
        std::vector<const Lamp*> want[2];
        for (const Rank& r : order_) {
            const Lamp& l = lamps[r.lamp];
            Kept* k = find(l.id);
            const bool had = k && k->count == l.tiles() && k->first < LampTiles::kLargeTiles;
            bool is_large = l.detail > 0 || (l.detail == 0 && r.size > (had ? 0.7f : 1.0f));
            if (is_large && large < l.tiles()) is_large = false;
            uint32_t& left = is_large ? large : small;
            if (left < l.tiles()) { if (k) kept_.erase(l.id); continue; }
            left -= l.tiles();
            if (k && k->count == l.tiles() && (k->first < LampTiles::kLargeTiles) == is_large) {
                for (uint32_t t = 0; t < k->count; ++t) taken[k->first + t] = true;
            } else {
                if (k) kept_.erase(l.id);
                want[is_large ? 0 : 1].push_back(&l);
            }
        }
        // Then the new ones: six in a row from the front, single ones from the back.
        for (int c = 0; c < 2; ++c)
            for (const Lamp* l : want[c]) {
                const uint32_t from = c == 0 ? 0u : LampTiles::kLargeTiles, to = c == 0 ? LampTiles::kLargeTiles : LampTiles::kTiles;
                const uint32_t n = l->tiles();
                for (uint32_t s = 0; s + n <= to - from; ++s) {
                    const uint32_t first = l->spot ? to - 1 - s : from + s;
                    bool room = true;
                    for (uint32_t t = 0; t < n; ++t) room = room && !taken[first + t];
                    if (!room) continue;
                    for (uint32_t t = 0; t < n; ++t) taken[first + t] = true;
                    // Whoever had them and is not in the view gives them back.
                    std::erase_if(kept_, [&](const auto& e) { return e.second.first < first + n && first < e.second.first + e.second.count; });
                    Kept k;
                    k.first = first; k.count = n;
                    kept_[l->id] = k;
                    break;
                }
            }
    }

    /// The lamps to go through in this frame, as places in `lamps`: those that have to be
    /// drawn, then those to look at.
    struct Due { uint32_t lamp; bool must; };
    std::vector<Due> due(const std::vector<Lamp>& lamps, uint64_t frame) const {
        std::vector<Due> out;
        for (const Rank& r : order_) {
            if (out.size() == kNew) break;
            const Kept* k = find(lamps[r.lamp].id);
            if (k && (!k->drawn || k->as != lamps[r.lamp])) out.push_back({r.lamp, true});
        }
        const size_t musts = out.size();
        for (const Rank& r : order_) {
            const Kept* k = find(lamps[r.lamp].id);
            if (k && k->drawn && k->as == lamps[r.lamp]) out.push_back({r.lamp, false});
        }
        const auto waited = [&](const Due& d) {   // where something moves, four times as often
            const Kept& k = *find(lamps[d.lamp].id);
            return (frame - k.looked) * (k.moving ? 4u : 1u);
        };
        std::stable_sort(out.begin() + static_cast<std::ptrdiff_t>(musts), out.end(), [&](const Due& a, const Due& b) { return waited(a) > waited(b); });
        out.resize(std::min(out.size(), std::max<size_t>(musts, kLooks)));
        return out;
    }

    /// Looked at. True: it has to be drawn, and counts as drawn from now on.
    bool look(const Lamp& l, bool must, uint64_t content, bool moving, uint64_t frame) {
        Kept& k = kept_.at(l.id);
        const bool draw = must || moving || k.moving || k.content != content;
        k.looked = frame; k.content = content; k.moving = moving; k.as = l; k.drawn = true;
        return draw;
    }

    static constexpr uint32_t kNone = UINT32_MAX;
    /// Its first tile, or kNone while it has none that shows it.
    uint32_t first_tile(uint64_t id) const {
        const Kept* k = find(id);
        return k && k->drawn ? k->first : kNone;
    }
    void forget() { kept_.clear(); }

private:
    struct Rank { float size; uint32_t lamp; };
    struct Kept {
        uint32_t first = 0, count = 0;
        uint64_t looked = 0, content = 0;
        bool     drawn = false, moving = false;
        Lamp     as;
    };
    Kept* find(uint64_t id) { const auto it = kept_.find(id); return it == kept_.end() ? nullptr : &it->second; }
    const Kept* find(uint64_t id) const { const auto it = kept_.find(id); return it == kept_.end() ? nullptr : &it->second; }

    std::vector<Rank> order_;
    std::unordered_map<uint64_t, Kept> kept_;
};

}  // namespace gws::renderer::gpu
